// ===========================================================================
// レーン D の MCP 登録口（W05-01b。EnsureMcpMethodTable() が呼ぶ）。
// 中身は各レーンが書く。Application.h は変えない（W7 まで凍結）。
// Application の private に触れる処理は core/AppAccess.h のレーン D のブロックへ宣言する。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/AppAccess.h"
#include "core/mcp/McpManifestBuild.h"

namespace dx12e
{
void McpRegistrar::RegisterLaneD(Application& app, McpContext& ctx)
{
    using mcpdata::P;
    // 段 0（docs/SCENE_LOAD_UNOPAK_DESIGN.md §9）: シーン切替の計測。meta を直接渡す多重定義＝データ表（ManifestData.inc）は触らない。
    // 実体は core/ApplicationSceneSwitchProfile.cpp。op:"start" で自動切替を始め、op:"status" で終わりを待ち、op:"result" で JSON を受け取る。
    McpMeta m;
    m.summary    = "シーン切替の計測。op:start で「scene へ切替 → returnScene へ戻る」を runs 回自動で行い、op:result で段ごとの実時間 / CPU・"
                   "フレーム間隔の p50/p99/最大・WaitIdle の呼び出し元・重いアセットを返す（cold/warm 別の中央値つき）";
    m.keywords   = "scene switch profile シーン切替 計測 ロード時間 loadprof WaitIdle フレーム間隔 cold warm";
    m.category   = "perf";
    m.group      = "perf";
    m.target     = "scene_switch";
    m.effect     = McpEffect::Runtime;
    m.timeoutMs  = 10000;
    m.params     = {P("op", "enum", false, "start|status|result|cancel|arm|disarm|clear", nullptr, nullptr, "\"status\"",
                      "start=自動切替を始める / status=進み具合 / result=結果 JSON / cancel / arm・disarm=Lua などの切替を受動的に計測 / clear=記録を捨てる"),
                    P("scene", "assetPath", false, nullptr, nullptr, nullptr, nullptr, "start: 切替先のシーン（assets 相対。例 scenes/main.json）"),
                    P("returnScene", "assetPath", false, nullptr, nullptr, nullptr, nullptr, "start: 戻り先（省略時は今開いているシーン）"),
                    P("mode", "enum", false, "runtime|editor", nullptr, nullptr, "\"runtime\"", "runtime=Play 中の loadScene 相当（要 Playing）/ editor=open_scene 相当（要 Editor）"),
                    P("runs", "int", false, nullptr, "1", "50", "1", "往復の回数（1 往復 = scene へ 1 回 + returnScene へ 1 回）"),
                    P("settleFrames", "int", false, nullptr, "0", "600", "10", "切替どうしの間に空けるフレーム数"),
                    P("timeoutSec", "int", false, nullptr, "5", "900", "120", "1 回の切替の打ち切り秒")};
    m.next       = {{"scene_switch_profile", "op:status で state が done になるまで待ってから op:result"}};
    m.examples   = {{"{\"op\":\"start\",\"scene\":\"scenes/main.json\",\"runs\":3}", "Play 中に main へ 3 往復して計測"}};
    app.McpDefine("scene_switch_profile", McpMeta(m), MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = AppAccess::SceneSwitchMcp(app, params);
        });

    // D4: Lua デバッガ（docs/LUA_DEBUGGER.md）。ブレークポイント・止まった位置の確認・ステップ。実体は core/ApplicationLuaDebug.cpp。
    McpMeta dm;
    dm.summary   = "Lua デバッガ。ブレークポイントを置いて Play し、ブレーク中のコールスタック・ローカル・アップバリュー・式の評価を見て、ステップ / 続行する。"
                   "ブレーク中もエディタと MCP の読み取りは動く（ゲームの時間・物理・Lua は進まない）";
    dm.keywords  = "lua debugger debug breakpoint step stack locals watch evaluate デバッガ ブレークポイント ステップ実行 ローカル変数 ウォッチ";
    dm.category  = "script";
    dm.group     = "script";
    dm.target    = "lua_debug";
    dm.effect    = McpEffect::Runtime;
    dm.timeoutMs = 10000;
    dm.params    = {P("op", "enum", false,
                      "status|set_breakpoint|remove_breakpoint|clear_breakpoints|breakpoints|break_on_error|add_watch|remove_watch|watches|stack|locals|upvalues|children|evaluate|continue|step_over|step_in|step_out|pause|cancel_pause",
                      nullptr, nullptr, "\"status\"",
                      "status=停止状態とブレークポイント / set_breakpoint=file,line(,condition,hitCount,enabled) / stack・locals・upvalues・children・evaluate=止まっている間だけ / continue・step_*=再開"),
                    P("file", "string", false, nullptr, nullptr, nullptr, nullptr, "set/remove_breakpoint: チャンク名（例 components/Door.lua）。末尾一致で照合"),
                    P("line", "int", false, nullptr, "1", nullptr, nullptr, "set/remove_breakpoint: 行番号"),
                    P("condition", "string", false, nullptr, nullptr, nullptr, nullptr, "set_breakpoint: Lua の式（止まる位置のローカルが見える）。真のときだけ止まる"),
                    P("hitCount", "int", false, nullptr, "0", nullptr, "0", "set_breakpoint: N 回目以降だけ止まる（0=毎回）"),
                    P("enabled", "bool", false, nullptr, nullptr, nullptr, nullptr, "set_breakpoint / break_on_error: 有効か"),
                    P("once", "bool", false, nullptr, nullptr, nullptr, nullptr, "break_on_error: 同じエラーは 1 回だけ止める"),
                    P("expr", "string", false, nullptr, nullptr, nullptr, nullptr, "evaluate / add_watch / children(root:expr): Lua の式。evaluate は代入・文も可（ローカルへの代入は書き戻す）"),
                    P("frame", "int", false, nullptr, "0", nullptr, "0", "stack の番号（0=止まった位置）"),
                    P("root", "enum", false, "local|upvalue|expr", nullptr, nullptr, "\"local\"", "children: たどる根"),
                    P("index", "int", false, nullptr, "0", nullptr, nullptr, "children: locals / upvalues の ord / remove_watch の番号"),
                    P("path", "array", false, nullptr, nullptr, nullptr, nullptr, "children: 子の ord の列（-1=メタテーブル）")};
    dm.next      = {{"lua_debug", "op:status で stopped:true を確認 → stack / locals → step_over / continue"}};
    dm.examples  = {{"{\"op\":\"set_breakpoint\",\"file\":\"components/Door.lua\",\"line\":12}", "Door.lua の 12 行目にブレークポイント"},
                    {"{\"op\":\"locals\"}", "止まっている位置のローカル"}};
    app.McpDefine("lua_debug", McpMeta(dm), MCP_REG_HANDLER
        {
            resp["ok"] = true;
            resp["result"] = AppAccess::LuaDebugMcp(app, params);
        });
}
} // namespace dx12e
