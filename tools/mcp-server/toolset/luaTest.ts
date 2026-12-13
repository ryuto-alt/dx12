// dx12_lua_test: プロジェクトの Lua ユニットテスト(<project>/tests/**/*.test.lua)をヘッドレスで走らせる合成ツール。
//
// 実体は `DX12Engine.exe --lua-test <project> [pattern] --out <json>`(窓も GPU も作らない別プロセス。起動中のエディタには触らない)。
//   テストは 1 件ごとに Play 開始と同じ順序で Lua を作り直して走る。書き方は docs/SCRIPTING.md「Lua のテスト」。
//   終了コード 0 = 全部通った / 1 = 失敗あり / 2 = 実行できなかった(テスト 0 件を含む)。
//
// 登録の作法は luaStep.ts と同じ:
//   ・legacy 面(旧 220 本のスナップショット)には出さない
//   ・full 面: tools/list の末尾 / core・shell 面: tools/list には出さず dx12_call で使う
// 承認: プロジェクトの Lua はエンジンのサンドボックス(io / os 無し)の中で走り、プロジェクトは書き換えない(読むだけ)ので guarded にはしない。
// 長い実行: timeoutSec(既定 120・最大 600)で打ち切る。それ以上かかるなら pattern で分けるか、dx12_job_start の external でこのコマンドを走らせる。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";
import { z } from "zod";
import { errResult, server, type ToolResult } from "./core.ts";
import { ENHANCED, SURFACE, TOOL_REGISTRY, ERROR_BODY } from "../toolRuntime.ts";
import { unknownKeyIssues, bodyFromIssues } from "../validate.ts";
import { envelope } from "../errors.ts";
import { locateBuild } from "../fleet/instance.ts";

export const LUA_TEST_TOOLS = ["dx12_lua_test"];

const DEFAULT_TIMEOUT_SEC = 120;
const MAX_TIMEOUT_SEC = 600;

const SHAPE: Record<string, z.ZodTypeAny> = {
  project: z.string().min(1).describe("プロジェクトのフォルダ(.dx12proj の置き場。<project>/tests/**/*.test.lua を走らせる。assets / scripts はそのフォルダの下)。"),
  pattern: z.string().optional().describe("「<ファイル> :: <テスト名>」への部分一致で絞る(大文字小文字を無視。* は任意の並び)。例: \"door\" / \"Door*opens\"。省略 = 全部。"),
  timeoutSec: z.number().int().min(1).max(MAX_TIMEOUT_SEC).optional().describe(`打ち切る秒数(既定 ${DEFAULT_TIMEOUT_SEC}、最大 ${MAX_TIMEOUT_SEC})。`),
  verbose: z.boolean().optional().describe("true なら通ったテストも cases に全部入れる(既定は失敗したものだけ。通ったものは passedNames に名前だけ)。"),
  engine: z.string().optional().describe("DX12Engine.exe のパス(省略時は DX12_LUA_TEST_EXE → DX12_FLEET_BUILD_DIR → リポジトリの build\\release → インストール済み)。"),
};

const DESCRIPTION =
  "プロジェクトの Lua ユニットテスト(<project>/tests/**/*.test.lua)をヘッドレスで走らせて結果を返す(窓も GPU も使わない別プロセス。起動中のエディタには触らない)。"
  + "テストは test(\"名前\", function() ... end) と expect(x):toBe(y)、step(frames) / seconds(sec) / spawn(name, script, props) / emit(event) で書く(docs/SCRIPTING.md「Lua のテスト」)。"
  + "返り値: {ok, exitCode, total, passed, failed, durationMs, cases:[{file,name,passed,message,ms}](失敗のみ。verbose:true で全部), passedNames, errors, files}。"
  + "失敗の message は tests/x.test.lua:行: 形式で位置つき。終了コード 2(テスト 0 件・ファイルの読み込み失敗)は ok:false で errors に理由が入る。";

export function resolveEngineExe(explicit?: string, env: NodeJS.ProcessEnv = process.env): string | null {
  const cands: string[] = [];
  if (explicit) cands.push(explicit);
  if (env.DX12_LUA_TEST_EXE) cands.push(env.DX12_LUA_TEST_EXE);
  for (const c of cands) if (fs.existsSync(c)) return path.resolve(c);
  if (explicit) return null;   // 明示されたのに無い = 黙って別の exe にしない
  const { build } = locateBuild({ buildDir: env.DX12_FLEET_BUILD_DIR }, env);
  return build?.exe ?? null;
}

/** エンジンの --lua-test の JSON を、AI が読みやすい形に整える(失敗だけ全文・通ったものは名前だけ)。純関数。 */
export function shapeLuaTestResult(raw: any, exitCode: number | null, verbose: boolean): Record<string, unknown> {
  const cases: any[] = Array.isArray(raw?.cases) ? raw.cases : [];
  const failed = cases.filter((c) => !c.passed);
  const passed = cases.filter((c) => c.passed);
  const out: Record<string, unknown> = {
    ok: !!raw?.ok && exitCode === 0,
    exitCode,
    project: raw?.project,
    pattern: raw?.pattern ?? "",
    total: raw?.total ?? cases.length,
    passed: raw?.passed ?? passed.length,
    failed: raw?.failed ?? failed.length,
    durationMs: raw?.durationMs,
    files: raw?.files ?? [],
    errors: raw?.errors ?? [],
    cases: verbose ? cases : failed,
  };
  if (!verbose) out.passedNames = passed.map((c) => `${c.file} :: ${c.name}`);
  return out;
}

async function runLuaTest(a: any): Promise<Record<string, unknown>> {
  const exe = resolveEngineExe(a.engine);
  if (!exe) {
    throw Object.assign(new Error("DX12Engine.exe が見つからない"), {
      errName: "E_FLEET_EXE_MISSING",
      hint: "engine にパスを渡すか、環境変数 DX12_LUA_TEST_EXE / DX12_FLEET_BUILD_DIR を設定する(リポジトリの build\\release に置いてもよい)",
    });
  }
  const project = path.resolve(a.project);
  if (!fs.existsSync(project)) {
    throw Object.assign(new Error(`プロジェクトのフォルダが無い: ${project}`), { errName: "E_INVALID_PARAM", hint: "project に .dx12proj のあるフォルダを渡す" });
  }
  const timeoutMs = (a.timeoutSec ?? DEFAULT_TIMEOUT_SEC) * 1000;
  const outFile = path.join(os.tmpdir(), `dx12_lua_test_${process.pid}_${Date.now()}.json`);
  const args = ["--lua-test", project];
  if (a.pattern) args.push(a.pattern);
  args.push("--out", outFile);
  try {
    const exitCode = await new Promise<number | null>((resolve, reject) => {
      const child = spawn(exe, args, { cwd: path.dirname(exe), stdio: "ignore", windowsHide: true, env: { ...process.env, DX12E_NO_SPLASH: "1" } });
      const timer = setTimeout(() => {
        try {
          if (process.platform === "win32" && child.pid != null) spawn("taskkill", ["/PID", String(child.pid), "/T", "/F"], { stdio: "ignore", windowsHide: true });
          else child.kill("SIGKILL");
        } catch { /* もう死んでいる */ }
        reject(Object.assign(new Error(`Lua テストが ${a.timeoutSec ?? DEFAULT_TIMEOUT_SEC} 秒で終わらなかったので止めた`), {
          errName: "E_ENGINE_TIMEOUT", hint: "pattern で絞るか、timeoutSec を伸ばす(最大 600)。無限ループのテストが無いかも確認する",
        }));
      }, timeoutMs);
      child.once("error", (e) => { clearTimeout(timer); reject(e); });
      child.once("exit", (code) => { clearTimeout(timer); resolve(code); });
    });
    let raw: any = null;
    try { raw = JSON.parse(fs.readFileSync(outFile, "utf8")); } catch { /* 下で扱う */ }
    if (!raw) {
      throw Object.assign(new Error(`--lua-test が結果を書かずに終わった(exit ${exitCode})`), {
        errName: "E_INTERNAL", hint: "DX12Engine.exe が --lua-test に対応した版か確認する(古いビルドは知らない引数なので普通に起動してしまう)",
      });
    }
    return shapeLuaTestResult(raw, exitCode, !!a.verbose);
  } finally {
    try { fs.rmSync(outFile, { force: true }); } catch { /* 無ければ良い */ }
  }
}

if (ENHANCED && SURFACE !== "legacy") {
  const name = "dx12_lua_test";
  const title = "Lua のテストを走らせる";
  const declared = Object.keys(SHAPE);
  const annotations = { readOnlyHint: true, destructiveHint: false, idempotentHint: true, openWorldHint: false };
  const invoke = async (args: any): Promise<ToolResult> => {
    const issues = unknownKeyIssues(args ?? {}, declared);
    if (issues.length > 0) {
      const body = bodyFromIssues(name, args ?? {}, issues, declared);
      const res: ToolResult = { content: [{ type: "text", text: JSON.stringify(envelope(body)) }], isError: true };
      ERROR_BODY.set(res, body);
      return res;
    }
    try {
      const data = await runLuaTest(args ?? {});
      return { content: [{ type: "text", text: JSON.stringify(data) }], structuredContent: { result: data as any } };
    } catch (e: any) {
      return errResult(e);
    }
  };
  const hidden = SURFACE === "shell" || SURFACE === "core";
  const registered = server.registerTool(
    name,
    { title, description: DESCRIPTION, inputSchema: z.object(SHAPE).passthrough() as any, annotations: { title, ...annotations } },
    async (args: any) => invoke(args),
  );
  if (hidden) registered.disable();
  TOOL_REGISTRY.set(name, {
    name, title, description: DESCRIPTION, shape: SHAPE, annotations, tier: "core", core: false, coreDescription: DESCRIPTION,
    extraKeywords: "lua test unit テスト ユニットテスト expect 検証 回帰 ヘッドレス 実行 tests", invoke: (args: any) => invoke(args), listed: !hidden, registered,
  });
}
