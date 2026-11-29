// チェックリストの「機械で回せる部分」を一巡する道具（NB-A2）。偽エンジン（tools/mcp-server/mockEngine.ts）専用。
//   node tools/dogfood/walk.mjs --wave w2 --fake [--merged A15,C8 | --ref <git ref>] [--json <file>]
// やること:
//   * 項目のマージの有無で n/a のチェックを外す（collect.mjs と同じ判定: notApplicable）
//   * mcp 手順を偽エンジンへ送り、応答の ok を数える（未知の method はエラーで拾う）
//   * judge 手順は台帳（judges.json）の行を引くだけ。判定そのもの（数値の合否）は実行しない・期待値を持たない
//   * engine / input / file / note / screenshot / wait はエージェントの手順として数える
// これは合否を作らない（results.json を書かない）。手順の形・method 名・台帳の参照が壊れていないことを DG2 の前に確かめるための道具。
// 実エンジンには繋がない（書き込み系の method を実エンジンへ機械的に流さないため）。
import fs from "node:fs";
import net from "node:net";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { checkJudgeRegistry, detectMergedItems, loadJudges, notApplicable, repoRoot } from "./collect.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));

export function callMcp(port, method, params, timeoutMs = 3000) {
  return new Promise((resolve) => {
    const sock = net.connect(port, "127.0.0.1");
    const t = setTimeout(() => { sock.destroy(); resolve({ ok: false, error: "timeout" }); }, timeoutMs);
    let buf = "";
    sock.setEncoding("utf8");
    sock.on("connect", () => sock.write(JSON.stringify({ id: 1, method, params: params ?? {} }) + "\n"));
    sock.on("data", (d) => {
      buf += d;
      const nl = buf.indexOf("\n");
      if (nl < 0) return;
      clearTimeout(t); sock.destroy();
      try { resolve(JSON.parse(buf.slice(0, nl))); } catch { resolve({ ok: false, error: "bad json" }); }
    });
    sock.on("error", (e) => { clearTimeout(t); resolve({ ok: false, error: String(e.message ?? e) }); });
  });
}

function isUnknownMethod(r) { return r.error_code === 8 || /unknown method|timeout|no response|ECONN/i.test(String(r.error ?? "")); }

// call(method, params) → {ok, error?}。テストでは差し替えられる
export async function walkChecklist({ checklist, merged, call, judges }) {
  const na = notApplicable(checklist, merged);
  const reg = checkJudgeRegistry(judges);
  const pending = new Set(reg.pending);
  const rows = [];
  for (const c of checklist.checks) {
    if (na.has(c.id)) { rows.push({ id: c.id, status: "n/a", requires: na.get(c.id) }); continue; }
    const row = { id: c.id, status: "walked", mcp: { total: 0, ok: 0, failed: [] }, agentSteps: 0, judges: [] };
    for (const s of c.steps) {
      if (s.kind === "mcp") {
        row.mcp.total++;
        const r = await call(s.method, s.params);
        // 偽エンジンが実エンジンの引数の検査まで再現しない既存の method は、応答があれば（未知 method 以外のエラーも）届いたとみなす
        if (r && (r.ok || !isUnknownMethod(r))) row.mcp.ok++; else row.mcp.failed.push({ method: s.method, error: r?.error ?? "no response" });
      } else if (s.kind === "judge") {
        row.judges.push({ ref: s.ref, state: judges[s.ref] ? (pending.has(s.ref) ? "pending" : "resolved") : "missing" });
      } else if (s.kind !== "wait") row.agentSteps++;
    }
    rows.push(row);
  }
  const walked = rows.filter((r) => r.status === "walked");
  return {
    wave: checklist.wave,
    notApplicable: rows.filter((r) => r.status === "n/a").map((r) => ({ id: r.id, requires: r.requires })),
    walked: walked.length,
    mcpFailed: walked.flatMap((r) => r.mcp.failed.map((f) => ({ id: r.id, ...f }))),
    judgeMissing: walked.flatMap((r) => r.judges.filter((j) => j.state === "missing").map((j) => ({ id: r.id, ref: j.ref }))),
    judgePending: [...new Set(walked.flatMap((r) => r.judges.filter((j) => j.state === "pending").map((j) => j.ref)))],
    rows,
  };
}

function arg(args, name) { const i = args.indexOf(name); return i >= 0 ? args[i + 1] : undefined; }

async function main(args) {
  const wave = arg(args, "--wave");
  if (!wave || !args.includes("--fake")) { console.error("使い方: walk.mjs --wave <w> --fake [--merged A,B | --ref <git ref>] [--json <file>]（偽エンジン専用）"); return 2; }
  const checklist = JSON.parse(fs.readFileSync(path.join(here, "checklists", `${wave}.json`), "utf8"));
  const m = arg(args, "--merged");
  const merged = m !== undefined ? new Set(m.split(",").map((x) => x.trim()).filter(Boolean)) : detectMergedItems(repoRoot, arg(args, "--ref") ?? "HEAD", checklist.wave);
  const { startMockEngine } = await import("../mcp-server/mockEngine.ts");
  const names = [...new Set(checklist.checks.flatMap((c) => c.steps.filter((s) => s.kind === "mcp").map((s) => s.method)))];
  const eng = await startMockEngine({ methods: names.map((name) => ({ name, category: "dogfood", summary: `fake ${name}`, effect: "write_scene", mode: "any", timeoutMs: 8000, params: [], source: "meta" })) });
  try {
    const rep = await walkChecklist({ checklist, merged, judges: loadJudges(), call: (method, params) => callMcp(eng.port, method, params) });
    const text = JSON.stringify(rep, null, 2) + "\n";
    const out = arg(args, "--json");
    if (out) fs.writeFileSync(out, text);
    console.log(JSON.stringify({ wave: rep.wave, walked: rep.walked, notApplicable: rep.notApplicable.length, mcpFailed: rep.mcpFailed.length, judgeMissing: rep.judgeMissing.length, judgePending: rep.judgePending.length }));
    return rep.mcpFailed.length || rep.judgeMissing.length ? 1 : 0;
  } finally { await eng.close(); }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main(process.argv.slice(2)).then((c) => { process.exitCode = c; }, (e) => { console.error(String(e?.stack ?? e)); process.exitCode = 2; });
}
