// ドッグフードの結果の検証・証拠の収集・不具合の採番（W05-38）。依存なし。LLM は呼ばない。
//   node tools/dogfood/collect.mjs validate-checklist [--wave w05|w1|w2 | --file <path>]
//   node tools/dogfood/collect.mjs collect --wave w05 --results <results.json> [--evidence-root <dir>] [--out <dir>] [--checklist <path>] [--merged A15,C8 | --ref <git ref>]
//   node tools/dogfood/collect.mjs applicability --wave w2 [--merged ... | --ref ...]   # どのチェックが n/a か（項目のマージの有無）
//   node tools/dogfood/collect.mjs judges [--check]                                  # 判定の台帳の実体の確認（実体の無い行は item のマージ待ち）
// 出力: <out>/{results.json, bugs.json, shots/, logs/, json/}。既定の <out> は %USERPROFILE%\dx12-scorecard\dogfood\<wave>\
// 不具合は DF-<WAVE>-NN。再実行では既存の bugs.json を保ち、同じチェック・同じ DPI の open の不具合は増やさない（不具合は ID + DPI の単位）。
// 終了コード 1: blocker/major の open、証拠の欠落、または blocker/major が緑でない（未実施・blocked・skip・fail。--gate で対象を絞れる）。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { execFileSync } from "node:child_process";

const here = path.dirname(fileURLToPath(import.meta.url));
export const repoRoot = path.resolve(here, "..", "..");
export const NA_STATUS = "n/a"; // 結果に書くのは collect だけ。チェックの requires の項目がマージされていないとき（skip ではない）
export const ITEM_ID = /^[A-Z][A-Za-z0-9.-]*$/;
export const SEVERITIES = ["blocker", "major", "minor"];
export const EVIDENCE_KINDS = ["screenshot", "json", "log"];
export const STATUSES = ["pass", "fail", "skip", "blocked"];
export const BUG_STATUSES = ["open", "fixed", "verified"];
export const CHECK_REQUIRED = ["id", "area", "steps", "expect", "evidence", "severityIfFail"];
export const RESULT_REQUIRED = ["id", "status"];
export const BUG_REQUIRED = ["id", "checkId", "severity", "area", "title", "expected", "actual", "evidence", "status"];
export const FILE_BASES = ["project", "instance"];
// エンジンに無い・別の意味を持つ引数（チェックリストに書かせない）
const BAD_ENGINE_ARGS = ["--env", "--fresh-settings", "--splash-dump", "--no-dxr"];
export const STEP_KINDS = {
  mcp: { req: ["method"], opt: ["params"] },
  input: { req: ["op"], opt: ["params"], ops: ["virtual_input", "find", "pointer", "key", "screenshot"] },
  wait: { req: ["ms"], opt: [] },
  file: { req: ["path", "check"], opt: ["pattern", "base"], checks: ["exists", "absent", "record_hash", "hash_unchanged", "hash_changed", "contains"] },
  engine: { req: ["action"], opt: ["args", "env", "idleMin", "freshData"], actions: ["start", "stop", "restart", "kill", "idle_exit", "run"] },
  screenshot: { req: ["id"], opt: [] },
  note: { req: ["text"], opt: [] },
  // 合否を決める関数の呼び出し。ref は judges.json の行。数値の期待は台帳が指す既存のテスト・スクリプトが持つ（ここには書かない）
  judge: { req: ["ref"], opt: ["args"] },
};
// 実マウス・フォーカス・前面化を要求する語（手順の文言にも入れない）
const FORBIDDEN = /SendInput|mouse_event|SetCursorPos|SetForegroundWindow|computer-use|PrintWindow|実マウス|実キーボード|前面化して|フォーカスを(?:移|奪|与)/;

export function validateStep(s, where, errs) {
  if (!s || typeof s !== "object" || Array.isArray(s)) return errs.push(`${where}: 手順がオブジェクトでない`);
  const def = STEP_KINDS[s.kind];
  if (!def) return errs.push(`${where}: 未知の kind ${JSON.stringify(s.kind)}`);
  const allowed = new Set(["kind", ...def.req, ...def.opt]);
  for (const k of def.req) if (s[k] === undefined) errs.push(`${where}: ${s.kind} に ${k} が無い`);
  for (const k of Object.keys(s)) if (!allowed.has(k)) errs.push(`${where}: ${s.kind} に不明なキー ${k}`);
  if (def.ops && !def.ops.includes(s.op)) errs.push(`${where}: input.op が不正 ${s.op}`);
  if (def.checks && !def.checks.includes(s.check)) errs.push(`${where}: file.check が不正 ${s.check}`);
  if (def.actions && !def.actions.includes(s.action)) errs.push(`${where}: engine.action が不正 ${s.action}`);
  if (s.kind === "wait" && !(Number.isInteger(s.ms) && s.ms >= 0)) errs.push(`${where}: wait.ms が非負整数でない`);
  if (s.kind === "engine" && s.args !== undefined && !(Array.isArray(s.args) && s.args.every((a) => typeof a === "string"))) errs.push(`${where}: engine.args が文字列の配列でない`);
  if (s.kind === "engine") {
    for (const a of s.args ?? []) if (BAD_ENGINE_ARGS.includes(a)) errs.push(`${where}: engine.args に使えない引数 ${a}`);
    if (s.env !== undefined) {
      if (!(Array.isArray(s.env) && s.env.every((e) => typeof e === "string" && /^[A-Za-z_][A-Za-z0-9_]*=/.test(e) && !/^ANTHROPIC/i.test(e)))) errs.push(`${where}: engine.env が NAME=VALUE の配列でない（ANTHROPIC* は不可）`);
    }
    if (s.idleMin !== undefined && !(typeof s.idleMin === "number" && s.idleMin > 0)) errs.push(`${where}: engine.idleMin が正の数でない`);
    if (s.freshData !== undefined && typeof s.freshData !== "boolean") errs.push(`${where}: engine.freshData が真偽値でない`);
    if (s.freshData && !["start", "restart"].includes(s.action)) errs.push(`${where}: freshData は start / restart だけ`);
    if (s.action === "run") {
      const a = s.args ?? [];
      const i = a.indexOf("--splash-selftest");
      if (i < 0 || !a[i + 1] || a[i + 1].startsWith("--")) errs.push(`${where}: run は --splash-selftest <dir> の形（次の引数が出力先）`);
    }
  }
  if (s.kind === "file") {
    if (s.base !== undefined && !FILE_BASES.includes(s.base)) errs.push(`${where}: file.base が不正 ${s.base}`);
    if (s.check === "contains" && !(typeof s.pattern === "string" && s.pattern)) errs.push(`${where}: contains には pattern が要る`);
    if (s.pattern !== undefined && s.check !== "contains") errs.push(`${where}: pattern は contains だけ`);
    // シーンは <プロジェクト>/assets/scenes/ にある（MCP の path は assets 相対の scenes/...、file の path は根から）
    if ((s.base ?? "project") === "project" && typeof s.path === "string" && /^scenes[\\/]/.test(s.path)) errs.push(`${where}: file.path は assets/scenes/... と書く（プロジェクトの根から）: ${s.path}`);
    // ログはエンジンの作業フォルダ（インスタンスフォルダ）の dx12_engine.log
    if (typeof s.path === "string" && /^engine.log$/i.test(s.path)) errs.push(`${where}: ログのファイル名は dx12_engine.log`);
  }
  if (FORBIDDEN.test(JSON.stringify(s))) errs.push(`${where}: 実マウス・フォーカスを要求する語が含まれる`);
}

// hash_* は同じ check の中で先に同じ path（と base）の record_hash が要る
function validateHashOrder(c, w, errs) {
  const recorded = new Set();
  for (const s of c.steps ?? []) {
    if (!s || s.kind !== "file") continue;
    const key = `${s.base ?? "project"}:${s.path}`;
    if (s.check === "record_hash") recorded.add(key);
    else if ((s.check === "hash_unchanged" || s.check === "hash_changed") && !recorded.has(key)) errs.push(`${w}: ${s.check} の前に同じ path の record_hash が無い (${s.path})`);
  }
}

const KNOWN_TOP = ["wave", "source", "version", "checks", "strictJudge", "pendingMethods"];

// opts.judges: judges.json の judges（あれば judge 手順の ref の実在を検査する）
export function validateChecklist(doc, opts = {}) {
  const errs = [];
  if (!doc || typeof doc !== "object") return ["チェックリストがオブジェクトでない"];
  if (typeof doc.wave !== "string" || !doc.wave) errs.push("wave が無い");
  if (!Number.isInteger(doc.version)) errs.push("version が整数でない");
  if (!Array.isArray(doc.checks) || doc.checks.length === 0) return [...errs, "checks が空"];
  for (const k of Object.keys(doc)) if (!KNOWN_TOP.includes(k)) errs.push(`不明な最上位のキー ${k}`);
  if (doc.pendingMethods !== undefined) {
    const pm = doc.pendingMethods;
    if (!pm || typeof pm !== "object" || Array.isArray(pm) || !Object.values(pm).every((v) => Array.isArray(v) && v.length && v.every((x) => typeof x === "string"))) errs.push("pendingMethods が {method: [チェック ID...]} の形でない");
  }
  const seen = new Set();
  for (const c of doc.checks) {
    const w = `check ${c?.id ?? "?"}`;
    if (!c || typeof c.id !== "string" || !/^[A-Z][0-9]+[a-z]?$/.test(c.id)) { errs.push(`${w}: id の形が不正`); continue; }
    if (seen.has(c.id)) errs.push(`${w}: id が重複`);
    seen.add(c.id);
    for (const k of ["area", "expect"]) if (typeof c[k] !== "string" || !c[k]) errs.push(`${w}: ${k} が無い`);
    if (!SEVERITIES.includes(c.severityIfFail)) errs.push(`${w}: severityIfFail が不正`);
    if (!Array.isArray(c.evidence) || c.evidence.length === 0 || !c.evidence.every((e) => EVIDENCE_KINDS.includes(e))) errs.push(`${w}: evidence が不正`);
    if (!Array.isArray(c.steps) || c.steps.length === 0) errs.push(`${w}: steps が空`);
    else c.steps.forEach((s, i) => validateStep(s, `${w} steps[${i}]`, errs));
    if (FORBIDDEN.test(String(c.expect))) errs.push(`${w}: expect に実マウス・フォーカスを要求する語`);
    for (const k of CHECK_REQUIRED) if (c[k] === undefined) errs.push(`${w}: ${k} が無い`);
    if (Array.isArray(c.steps)) validateHashOrder(c, w, errs);
    if (c.gate !== undefined && !(Array.isArray(c.gate) && c.gate.every((g) => typeof g === "string" && g))) errs.push(`${w}: gate が文字列の配列でない`);
    if (c.requires !== undefined && !(Array.isArray(c.requires) && c.requires.length && c.requires.every((r) => typeof r === "string" && ITEM_ID.test(r)))) errs.push(`${w}: requires が項目 ID の配列でない`);
    if (c.acceptance !== undefined && !(typeof c.acceptance === "string" && c.acceptance)) errs.push(`${w}: acceptance が文字列でない`);
    if (c.noJudge !== undefined && !(typeof c.noJudge === "string" && c.noJudge)) errs.push(`${w}: noJudge が理由の文字列でない`);
    if (doc.strictJudge) {
      // 期待値を手で書かない: 判定の関数を呼ぶ手順が 1 つ要る。無いなら noJudge に理由を書く
      if (typeof c.acceptance !== "string" || !c.acceptance) errs.push(`${w}: strictJudge では acceptance（EXEC の受け入れとの対応）が要る`);
      const hasJudge = Array.isArray(c.steps) && c.steps.some((s) => s?.kind === "judge");
      if (!hasJudge && !c.noJudge) errs.push(`${w}: judge 手順が無い（noJudge に理由が要る）`);
      if (hasJudge && c.noJudge) errs.push(`${w}: judge 手順があるのに noJudge がある`);
      if (!(Array.isArray(c.gate) && c.gate.length)) errs.push(`${w}: strictJudge では gate が要る`);
    }
    if (opts.judges) for (const s of c.steps ?? []) if (s?.kind === "judge" && !Object.hasOwn(opts.judges, s.ref)) errs.push(`${w}: judge の ref が台帳に無い ${s.ref}`);
    if (c.dpi !== undefined && !(Array.isArray(c.dpi) && c.dpi.every((d) => typeof d === "number" && d > 0))) errs.push(`${w}: dpi が不正`);
  }
  for (const c of doc.checks) for (const r of c.reuse ?? []) if (!seen.has(r) && !String(r).match(/^[A-Z][0-9]+[a-z]?$/)) errs.push(`check ${c.id}: reuse が不正 ${r}`);
  return errs;
}

// dpi の一覧を持たないチェックの結果に付いた dpi は無視する（外す）。一覧を持つチェックの dpi は一覧の中の数値でなければならない。
export function normalizeResults(doc, checklist) {
  const byId = new Map(checklist.checks.map((c) => [c.id, c]));
  for (const r of doc?.results ?? []) {
    const c = r && byId.get(r.id);
    if (c && !(c.dpi && c.dpi.length) && r.dpi !== undefined) delete r.dpi;
  }
  return doc;
}

export function validateResults(doc, checklist) {
  const errs = [];
  if (!doc || typeof doc !== "object") return ["結果がオブジェクトでない"];
  if (typeof doc.wave !== "string") errs.push("wave が無い");
  if (!doc.runner || typeof doc.runner.model !== "string" || typeof doc.runner.promptVersion !== "string") errs.push("runner.model / runner.promptVersion が無い");
  if (!Array.isArray(doc.results)) return [...errs, "results が配列でない"];
  const ids = new Set(checklist.checks.map((c) => c.id));
  const seen = new Set();
  for (const r of doc.results) {
    const w = `result ${r?.id ?? "?"}`;
    if (!r || !ids.has(r.id)) { errs.push(`${w}: チェックリストに無い ID`); continue; }
    const c = checklist.checks.find((x) => x.id === r.id);
    if (c.dpi && c.dpi.length) {
      if (typeof r.dpi !== "number" || !c.dpi.includes(r.dpi)) errs.push(`${w}: dpi は ${JSON.stringify(c.dpi)} のどれかの数値（${JSON.stringify(r.dpi)}）`);
    } else if (r.dpi !== undefined && typeof r.dpi !== "number") errs.push(`${w}: dpi が数値でない`);
    const key = `${r.id}@${r.dpi ?? ""}`;
    if (seen.has(key)) errs.push(`${w}: 同じ ID と DPI の結果が重複`);
    seen.add(key);
    if (!STATUSES.includes(r.status)) errs.push(`${w}: status が不正`);
    if (r.status === "fail" && !(typeof r.observed === "string" && r.observed)) errs.push(`${w}: fail には observed（実際に起きたこと）が要る`);
    for (const e of r.evidence ?? []) {
      if (!e || !EVIDENCE_KINDS.includes(e.kind) || typeof e.path !== "string" || !e.path) errs.push(`${w}: evidence の形が不正`);
    }
  }
  return errs;
}

export function nextBugNumber(bugs, wave) {
  const re = new RegExp(`^DF-${wave.toUpperCase()}-(\\d+)$`);
  let max = 0;
  for (const b of bugs) { const m = re.exec(b.id); if (m) max = Math.max(max, Number(m[1])); }
  return max + 1;
}

export function makeBugId(wave, n) { return `DF-${wave.toUpperCase()}-${String(n).padStart(2, "0")}`; }

// 失敗した結果から不具合を作る。不具合は チェック ID + DPI の単位（結果と同じ鍵）。
// 同じ鍵の open は増やさず、その鍵が pass したときだけ verified にする（別の DPI の pass では閉じない）。
export function deriveBugs(checklist, results, existing, nowIso) {
  const byId = new Map(checklist.checks.map((c) => [c.id, c]));
  const bugs = existing.map((b) => ({ ...b }));
  let n = nextBugNumber(bugs, checklist.wave);
  const dpiOf = (x) => x.dpi ?? null;
  for (const r of results.results) {
    const c = byId.get(r.id);
    const open = bugs.find((b) => b.checkId === r.id && dpiOf(b) === dpiOf(r) && b.status === "open");
    const fixed = bugs.find((b) => b.checkId === r.id && dpiOf(b) === dpiOf(r) && b.status === "fixed");
    if (r.status === "fail") {
      if (open) continue;
      // 直したと言われた（fixed）のにまた落ちた: 同じ不具合を開き直す（新しい番号にしない）
      if (fixed) { fixed.status = "open"; fixed.actual = r.observed; fixed.evidence = (r.evidence ?? []).map((e) => e.collected).filter(Boolean); fixed.reopenedAt = nowIso; continue; }
      const bug = {
        id: makeBugId(checklist.wave, n++), checkId: r.id, severity: c.severityIfFail, area: c.area,
        title: `${r.id}${r.dpi ? ` (dpi ${r.dpi})` : ""}: ${c.title ?? c.expect.slice(0, 60)}`, expected: c.expect, actual: r.observed,
        target: c.target ?? [], evidence: (r.evidence ?? []).map((e) => e.collected).filter(Boolean), status: "open", firstSeen: nowIso,
      };
      if (r.dpi) bug.dpi = r.dpi;
      bugs.push(bug);
    } else if (r.status === "pass") {
      // open（直さずに通った）も fixed（直したと言われて通った）も、その DPI が pass したら verified
      if (open) open.status = "verified";
      if (fixed) fixed.status = "verified";
    }
  }
  return bugs;
}

function safeName(s) { return String(s).replace(/[^A-Za-z0-9._-]/g, "_"); }

// 証拠を out の下へコピー。root の外・存在しないものは拒む（欠落は missing に記録）。
export function collectEvidence(results, evidenceRoot, outDir) {
  const missing = [];
  const sub = { screenshot: "shots", json: "json", log: "logs" };
  const root = path.resolve(evidenceRoot);
  const used = new Map();
  for (const r of results.results) {
    for (const e of r.evidence ?? []) {
      const abs = path.resolve(root, e.path);
      const rel = path.relative(root, abs);
      if (rel.startsWith("..") || path.isAbsolute(rel)) { missing.push(`${r.id}: 証拠の場所が root の外 ${e.path}`); continue; }
      if (!fs.existsSync(abs) || !fs.statSync(abs).isFile()) { missing.push(`${r.id}: 証拠が無い ${e.path}`); continue; }
      const dir = path.join(outDir, sub[e.kind]);
      fs.mkdirSync(dir, { recursive: true });
      let name = `${safeName(r.id)}${r.dpi ? `_dpi${r.dpi}` : ""}_${safeName(rel.split(path.sep).join("__").split("/").join("__"))}`;
      // 同じ名前に別のファイルが来たら番号を付ける（上書きしない）
      const stem = name;
      for (let k = 2; used.has(`${e.kind}/${name}`) && used.get(`${e.kind}/${name}`) !== abs; k++) name = `${k}_${stem}`;
      used.set(`${e.kind}/${name}`, abs);
      fs.copyFileSync(abs, path.join(dir, name));
      e.collected = `${sub[e.kind]}/${name}`;
    }
    if (r.status === "pass" || r.status === "fail") {
      const c = (results._checklistById ?? new Map()).get(r.id);
      if (c && (r.status === "pass" || r.status === "fail")) {
        for (const k of c.evidence) if (!(r.evidence ?? []).some((e) => e.kind === k)) missing.push(`${r.id}: 必要な証拠 ${k} が無い`);
      }
    }
  }
  return missing;
}

export function defaultOut(wave) { return path.join(process.env.USERPROFILE || os.homedir(), "dx12-scorecard", "dogfood", wave); }

function readJson(p) { return JSON.parse(fs.readFileSync(p, "utf8").replace(/^﻿/, "")); }

// 「全チェックが緑」の判定。scope（gate 名。省略で全チェック）の各チェック × 必要な DPI について、
// 結果が無い（notRun）・blocked・skip・fail は緑でない。blocker / major は ng、minor は warn に分ける。
export function evaluateGreen(checklist, mergedResults, gate) {
  const scope = checklist.checks.filter((c) => !gate || (c.gate ?? []).includes(gate));
  if (gate && scope.length === 0) throw new Error(`--gate ${gate} を持つチェックが無い（ゲート名の誤り）。使えるゲート: ${[...new Set(checklist.checks.flatMap((c) => c.gate ?? []))].join(", ") || "なし"}`);
  const byKey = new Map(mergedResults.map((r) => [`${r.id}@${r.dpi ?? ""}`, r]));
  const bucket = { notRun: [], blocked: [], skip: [], fail: [] };
  const ng = [], warn = [];
  for (const c of scope) {
    for (const d of c.dpi && c.dpi.length ? c.dpi : [undefined]) {
      const label = d === undefined ? c.id : `${c.id}@${d}`;
      const r = byKey.get(`${c.id}@${d ?? ""}`);
      const st = r ? r.status : "notRun";
      if (st === "pass") continue;
      bucket[st].push(label);
      (c.severityIfFail === "minor" ? warn : ng).push(label);
    }
  }
  return { scope: scope.map((c) => c.id), ...bucket, notGreenBlockerMajor: ng, notGreenMinor: warn };
}

// ---- 項目のマージの有無（「入った場合のみ」のチェックを skip ではなく n/a にする）
// 先端（ref）の履歴にある [W2-<ID>] で始まるコミットの件名から、マージ済みの項目の集合を作る。
export function detectMergedItems(root = repoRoot, ref = "HEAD", wave = "w2") {
  // 別の Wave（W0.5 / W1）の同名 ID を数えない。チェックリストの Wave（w2 → W2）だけを見る
  const tag = String(wave).toUpperCase().replace(/\./g, "\\.");
  const out = execFileSync("git", ["-C", root, "log", "--format=%s", `--grep=^\\[${tag}-`, ref], { encoding: "utf8", maxBuffer: 64 * 1024 * 1024 });
  const set = new Set();
  const re = new RegExp(`^\\[${tag}-([A-Za-z0-9.-]+)\\]`);
  for (const line of out.split(/\r?\n/)) { const m = re.exec(line); if (m) set.add(m[1]); }
  return set;
}

// requires の項目が 1 つでも merged に無いチェック → Map(id → 足りない項目)
export function notApplicable(checklist, merged) {
  const na = new Map();
  for (const c of checklist.checks) {
    const missing = (c.requires ?? []).filter((r) => !merged.has(r));
    if (missing.length) na.set(c.id, missing);
  }
  return na;
}

// ---- 判定の台帳（judges.json）。数値の合否は台帳が指す既存の関数が持つ
export function loadJudges(file = path.join(here, "judges.json")) { return readJson(file).judges; }

function listFiles(dir, exts, out = []) {
  if (!fs.existsSync(dir)) return out;
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const f = path.join(dir, e.name);
    if (e.isDirectory()) { if (e.name !== "node_modules" && e.name !== "__pycache__") listFiles(f, exts, out); } else if (exts.some((x) => e.name.endsWith(x))) out.push(f);
  }
  return out;
}

// 各行の実体の確認。item を持つ行は、実体が無ければ pending（その項目のマージ待ち）。item の無い行は実体が要る。
export function checkJudgeRegistry(judges, root = repoRoot) {
  const errors = [], pending = [], resolved = [];
  let cmake = null, uiText = null;
  for (const [ref, j] of Object.entries(judges)) {
    const w = `judge ${ref}`;
    if (!j || !["script", "ctest", "uitest"].includes(j.kind)) { errors.push(`${w}: kind が不正`); continue; }
    if (typeof j.target !== "string" || !j.target) { errors.push(`${w}: target が無い`); continue; }
    if (typeof j.run !== "string" || !j.run) errors.push(`${w}: run（呼び方）が無い`);
    if (j.item !== undefined && !ITEM_ID.test(j.item)) errors.push(`${w}: item の形が不正`);
    if (/[A-Za-z]:[\\/]|[\\/]Users[\\/]/.test(JSON.stringify(j))) errors.push(`${w}: 個人のパスを書かない`);
    let ok = false;
    if (j.kind === "script") {
      const f = path.join(root, j.target);
      ok = fs.existsSync(f);
      if (ok && j.symbol && fs.statSync(f).isFile() && !fs.readFileSync(f, "utf8").includes(j.symbol.replace(/^def /, ""))) { errors.push(`${w}: ${j.target} に ${j.symbol} が無い`); continue; }
      if (ok && j.limits && !fs.existsSync(path.join(root, j.limits))) ok = false;
    } else if (j.kind === "ctest") {
      cmake ??= ["tests/CMakeLists.txt", "CMakeLists.txt"].map((r) => { const f = path.join(root, r); return fs.existsSync(f) ? fs.readFileSync(f, "utf8") : ""; }).join("\n");
      ok = new RegExp(`\\b${j.target}\\b`, "i").test(cmake);
    } else {
      uiText ??= listFiles(path.join(root, "src", "gui"), [".cpp"]).map((f) => fs.readFileSync(f, "utf8")).join("\n");
      ok = uiText.includes(`"${j.target}"`);
    }
    // 呼べる判定が無い script の行（symbol も実コマンドも無い）は、ファイルが在っても解決済みにしない
    if (ok && j.kind === "script" && !j.symbol && !/^(node|pwsh|python)\s/.test(j.run)) { pending.push(ref); continue; }
    if (ok) resolved.push(ref);
    else if (j.item) pending.push(ref);
    else errors.push(`${w}: 実体が無い（${j.kind} ${j.target}）。まだ無いなら item（マージ待ちの項目）を書く`);
  }
  return { errors, pending, resolved };
}

export function collect({ checklistPath, resultsPath, evidenceRoot, outDir, gate, merged: mergedItems, now = new Date().toISOString() }) {
  const checklist = readJson(checklistPath);
  const ce = validateChecklist(checklist);
  if (ce.length) throw new Error("チェックリストが不正:\n" + ce.join("\n"));
  // requires の項目がマージされていなければ n/a（skip ではない。緑の判定の対象外）
  const mergedSet = mergedItems ?? (checklist.checks.some((c) => c.requires) ? detectMergedItems(repoRoot, "HEAD", checklist.wave) : new Set());
  const na = notApplicable(checklist, mergedSet);
  const results = normalizeResults(readJson(resultsPath), checklist);
  const ignoredNa = (results.results ?? []).filter((r) => na.has(r?.id)).map((r) => r.id);
  if (Array.isArray(results.results)) results.results = results.results.filter((r) => !na.has(r?.id));
  const re = validateResults(results, checklist);
  if (re.length) throw new Error("結果が不正:\n" + re.join("\n"));
  if (results.wave !== checklist.wave) throw new Error(`wave が食い違う: ${results.wave} / ${checklist.wave}`);
  if (gate && !checklist.checks.some((c) => (c.gate ?? []).includes(gate))) evaluateGreen(checklist, [], gate); // 未知のゲート名はここで落とす（何も書き込む前）
  fs.mkdirSync(outDir, { recursive: true });
  results._checklistById = new Map(checklist.checks.map((c) => [c.id, c]));
  const missing = collectEvidence(results, evidenceRoot ?? path.dirname(resultsPath), outDir);
  delete results._checklistById;
  const bugsPath = path.join(outDir, "bugs.json");
  const existing = fs.existsSync(bugsPath) ? readJson(bugsPath) : [];
  const bugs = deriveBugs(checklist, results, existing, now);
  // 過去の結果を保ち、再実行したチェックだけ差し替える
  const resPath = path.join(outDir, "results.json");
  let merged = results;
  if (fs.existsSync(resPath)) {
    const old = readJson(resPath);
    const keep = (old.results ?? []).filter((o) => !results.results.some((n) => n.id === o.id && (n.dpi ?? "") === (o.dpi ?? "")));
    merged = { ...results, results: [...keep, ...results.results] };
  }
  // n/a は保存した結果に残さず、毎回その時のマージの有無で作り直す（後から項目が入れば notRun に戻る）
  merged = { ...merged, results: [...merged.results.filter((r) => r.status !== NA_STATUS && !na.has(r.id)), ...[...na].map(([id, missing]) => ({ id, status: NA_STATUS, requires: missing, notes: `項目 ${missing.join(", ")} がマージされていない` }))] };
  fs.writeFileSync(resPath, JSON.stringify(merged, null, 2) + "\n");
  fs.writeFileSync(bugsPath, JSON.stringify(bugs, null, 2) + "\n");
  const green = evaluateGreen({ ...checklist, checks: checklist.checks.filter((c) => !na.has(c.id)) }, merged.results, gate);
  const cnt = (st) => merged.results.filter((r) => r.status === st).length;
  const summary = {
    wave: checklist.wave,
    gate: gate ?? null,
    pass: cnt("pass"),
    fail: cnt("fail"),
    blocked: cnt("blocked"),
    skip: cnt("skip"),
    notApplicable: [...na].map(([id, missing]) => ({ id, requires: missing })),
    ignoredNaResults: ignoredNa,
    notRun: green.notRun,
    notGreenBlockerMajor: green.notGreenBlockerMajor,
    notGreenMinor: green.notGreenMinor,
    openBugs: bugs.filter((b) => b.status === "open").length,
    openBlockerMajor: bugs.filter((b) => b.status === "open" && b.severity !== "minor").length,
    missingEvidence: missing,
  };
  return summary;
}

export function exitCodeOf(s) { return s.openBlockerMajor > 0 || s.missingEvidence.length > 0 || s.notGreenBlockerMajor.length > 0 ? 1 : 0; }

function arg(args, name) { const i = args.indexOf(name); return i >= 0 ? args[i + 1] : undefined; }

// --merged A15,C8 は検出を置き換える（テスト・手動用）。--ref はマージの検出に使う git の ref（既定 HEAD）
function mergedOf(args) {
  const m = arg(args, "--merged");
  if (m !== undefined) return new Set(m.split(",").map((x) => x.trim()).filter(Boolean));
  const ref = arg(args, "--ref");
  return ref ? detectMergedItems(repoRoot, ref, arg(args, "--wave") ?? "w2") : undefined;
}

function main(args) {
  const cmd = args[0];
  const wave = arg(args, "--wave");
  const checklistPath = arg(args, "--checklist") ?? arg(args, "--file") ?? (wave ? path.join(here, "checklists", `${wave}.json`) : undefined);
  if (cmd === "validate-checklist") {
    const files = checklistPath ? [checklistPath] : ["w05", "w1", "w2"].map((w) => path.join(here, "checklists", `${w}.json`));
    const judges = loadJudges();
    let bad = 0;
    for (const f of files) {
      const errs = validateChecklist(readJson(f), { judges });
      console.log(`${path.basename(f)}: ${errs.length ? "NG" : "OK"}`);
      for (const e of errs) console.log("  " + e);
      bad += errs.length;
    }
    return bad ? 1 : 0;
  }
  if (cmd === "collect") {
    const resultsPath = arg(args, "--results");
    if (!wave || !resultsPath) { console.error("--wave と --results が要る"); return 2; }
    const s = collect({ checklistPath, resultsPath, evidenceRoot: arg(args, "--evidence-root"), gate: arg(args, "--gate"), merged: mergedOf(args), outDir: arg(args, "--out") ?? defaultOut(wave) });
    console.log(JSON.stringify(s, null, 2));
    return exitCodeOf(s);
  }
  if (cmd === "applicability") {
    if (!checklistPath) { console.error("--wave か --checklist が要る"); return 2; }
    const cl = readJson(checklistPath);
    const mergedSet = mergedOf(args) ?? detectMergedItems(repoRoot, "HEAD", cl.wave);
    const na = notApplicable(cl, mergedSet);
    console.log(JSON.stringify({ wave: cl.wave, merged: [...mergedSet].sort(), notApplicable: [...na].map(([id, requires]) => ({ id, requires })), applicable: cl.checks.filter((c) => !na.has(c.id)).length }, null, 2));
    return 0;
  }
  if (cmd === "judges") {
    const r = checkJudgeRegistry(loadJudges());
    console.log(JSON.stringify({ resolved: r.resolved.length, pending: r.pending, errors: r.errors }, null, 2));
    return r.errors.length ? 1 : 0;
  }
  console.error("使い方: collect.mjs validate-checklist [--wave w05|w1|w2] | applicability | judges | collect --wave <w> --results <file> [--evidence-root d] [--out d] [--gate dg05a]");
  return 2;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try { process.exitCode = main(process.argv.slice(2)); } catch (e) { console.error(String(e?.message ?? e)); process.exitCode = 2; }
}
