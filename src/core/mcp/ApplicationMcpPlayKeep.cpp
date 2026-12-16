// ===========================================================================
// Play 中の変更を残す（E1）の MCP: play_changes（list / apply / discard）。
//   Stop したあと、モーダルで決めていない候補（MCP の Stop は聞かずに残しておく）を AI が見て、残すか捨てるかを決める。
//   次の Play を始めると候補は破棄される。stop の返り値の playChanges に件数が入る。
// ===========================================================================
#include "core/ApplicationInternal.h"
#include "core/mcp/McpRegistrar.h"
#include "core/AppAccess.h"
#include "core/mcp/McpManifestBuild.h"
#include "editor/PlayKeepCore.h"

namespace dx12e
{

void McpRegistrar::RegisterPlayKeep(Application& app, McpContext& ctx)
{
    using mcpdata::P;
    namespace McpErr = appdetail::McpErr;
    using appdetail::McpError;
    using json = nlohmann::json;

    McpMeta pc;
    pc.summary  = "Stop の後に残してある「Play 中の人の変更」を扱う。action=list（一覧）/ apply（残す。1 回の Undo で戻せる）/ discard（捨てる）。"
                  "人が Inspector・ギズモなどで変えた値と、「Stop 後も残す」と指定された値だけが対象（Lua や物理が動かした値は含まない）";
    pc.keywords = "play changes keep 残す Play中の変更 Stop 後 保持 discard apply";
    pc.category = "play"; pc.group = "play"; pc.target = "changes";
    pc.effect = McpEffect::WriteScene; pc.mode = "editor"; pc.timeoutMs = 10000;
    pc.params = {P("action", "enum", false, "list|apply|discard", nullptr, nullptr, "\"list\"", "list / apply / discard"),
                 P("indices", "array", false, nullptr, nullptr, nullptr, nullptr, "apply で残す行（list の index）。省くと全部"),
                 P("dryRun", "bool", false, nullptr, nullptr, nullptr, "false", "apply で true にすると書かずに対象だけ返す")};
    app.McpDefine("play_changes", McpMeta(pc), MCP_REG_HANDLER
        {
            if (app.m_engineMode == Application::EngineMode::Playing)
                throw McpError(McpErr::ModeConflict, "Play 中は使えません", "dx12_stop で止めてから呼ぶ");
            const std::string action = params.value("action", std::string("list"));
            auto& pk = app.m_editorCtx->playKeep;
            auto listJson = [&]()
            {
                json arr = json::array();
                int i = 0;
                for (const auto& c : pk.pending) { json j = playkeep::ToJson(c); j["index"] = i++; arr.push_back(std::move(j)); }
                return arr;
            };
            if (action == "list")
            {
                resp["ok"] = true;
                resp["result"] = {{"changes", listJson()}, {"count", pk.pending.size()},
                                  {"applicable", playkeep::CountApplicable(pk.pending)}};
                return;
            }
            if (action == "discard")
            {
                const size_t n = pk.pending.size();
                AppAccess::PlayKeepDiscardPending(app);
                resp["ok"] = true;
                resp["result"] = {{"discarded", n}};
                return;
            }
            if (action != "apply")
                throw McpError(McpErr::InvalidParam, "action は list / apply / discard", "例: action:\"apply\"");
            if (params.contains("indices") && params["indices"].is_array())
            {
                std::vector<bool> pick(pk.pending.size(), false);
                for (const auto& v : params["indices"])
                    if (v.is_number_integer() && v.get<int>() >= 0 && static_cast<size_t>(v.get<int>()) < pick.size())
                        pick[static_cast<size_t>(v.get<int>())] = true;
                for (size_t i = 0; i < pk.pending.size(); ++i) pk.pending[i].keep = pick[i];
            }
            if (params.value("dryRun", false))
            {
                resp["ok"] = true;
                resp["result"] = {{"dryRun", true}, {"wouldApply", playkeep::CountSelected(pk.pending)}, {"changes", listJson()}};
                return;
            }
            const size_t n = AppAccess::PlayKeepApplyPending(app);
            resp["ok"] = true;
            resp["result"] = {{"applied", n}, {"undo", "1 回の Undo で戻せます"}};
        });
}

} // namespace dx12e
